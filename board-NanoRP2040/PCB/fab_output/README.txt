rc_car -- gerbers + drill (+ BOM/centroid for assembly) for PCBWay

Board: 56 x 26mm, 2-layer, 1.6mm thickness, 1oz copper. RC car carrier board:
Arduino Nano RP2040 Connect (J2) on top, LiPo charge/protect/boost + DRV8833
motor driver + 6 LED drivers on the bottom.

Rev note: D1 was reversed (fixed, cathode now on SYS_5V matching the boost
topology); R3/R4 (MT3608 feedback divider) changed from a guessed 10k/1.3k
to the datasheet's own 110k/15k 1% reference design (same ~5V output,
~10x less divider quiescent current). MOTOR_GND_RET and PACK_GND are now
one net, tied by a direct PCB trace (J1 pad3->pad2) rather than relying on
J1's barrel-jack switch contact, which was found to fail stuck-open in
testing -- the charge/drive interlock that switch used to provide is now
done in firmware instead (rc_drive.c checks CHG_STAT before driving either
motor). See board-NanoRP2040/Board/rc_drive.c's file header for the pin
mapping and interlock behavior, and that commit for the matching
MOTOR_A/B_IN1/IN2 pin-assignment fix this uncovered.

NOT YET READY FOR AN ASSEMBLY QUOTE: added R12 (100R) + C5 (0.1uF), the
datasheet's own RC filter on U1(DW01A)'s VCC pin, in the schematic only --
schematic/ERC verified clean, but the area around U1 on the PCB is
already packed with 9+ other nets (OD, OC, FET_MID, CELL_NEG, PACK_GND,
VBATT, SW_NODE, NANO_3V3, CHG_STAT, SW_NODE, SYS_PWR all routed through
roughly a 20x20mm pocket) with no open space for 2 more 0805 parts and
their traces -- needs "Update PCB from Schematic" in KiCad to bring
R12/C5 in as unplaced footprints, then interactive placement/routing,
the same way the post-autoroute trace-widening pass was done by hand.
Bare-board gerbers/drill are unaffected (R12/C5 don't exist on the PCB
yet, so nothing on those layers changed) -- rc_car_BOM.csv already lists
both, but rc_car_centroid.csv won't have placement data for them until
that's done; don't send this BOM for an assembly quote until it does.

Verified via `kicad-cli pcb drc --severity-all`: 28 violations, 0 unconnected
(down from 149 before this pass's net-class/silkscreen cleanup). Every
remaining violation is accounted for below -- none are copper/electrical
defects. ERC: 14 violations, pre-existing, schematic untouched this pass.

J1 (DC barrel jack/switch), J2 (Nano RP2040 Connect), and SW1 (slide
switch) are all marked Do Not Populate (DNP), in both schematic and PCB
-- excluded from rc_car_centroid.csv, flagged "DNP" (not removed) in
rc_car_BOM.csv. They stay in the gerbers/DRC like any other footprint
(DNP doesn't remove copper or courtyard geometry, just placement).

Trace widths (net classes, sized against the DRV8833's own 1.5A/ch
continuous / ~2A peak rating and the MT3608 boost stage, since no real
motor spec exists in this repo -- see the project's own motor/SYS_PWR
discussion for the current-budget reasoning):
  Motor_Phase (MOTOR_A/B_T1/T2)          0.5mm
  Motor_Return (MOTOR_GND_RET)           1.0mm
  Power_Trunk (SYS_PWR/PACK_GND/VBATT/CELL_NEG)  1.5mm
  Default (everything else)              0.2mm
Freerouting treated these as targets, not hard minimums, and necked down
to as little as 0.4mm in a few tight spots near U4/U3 where it had no room
-- hand-widened where there was room to; a handful of short (<1.5mm) stubs
right at U4's pins could not be widened without re-routing and are being
accepted as-is (see "Known / accepted DRC items" below).

Known / accepted DRC items (will show up in a PCBWay file-review pass --
not defects, all deliberate):
  - J1 pad 1 (DC_IN) annular width 0.048mm vs 0.1mm minimum: intentional --
    the oversized drill vs. pad is there specifically to avoid a solder
    bridge to pad 3, per direct instruction from the board's designer.
  - H1/H2 (mounting holes) courtyard-overlap/npth-inside-courtyard against
    J2: H1, H2, J1, J2 and SW1 are all fixed in position (cannot move).
    J2's courtyard was already trimmed to its real pad extent on every
    edge that wasn't a measured dimension; what's left is bounded by
    H1/H2's own generic 2.75mm mounting-hole keepout circle (a
    kicad-footprint-generator default, not a real clearance requirement)
    -- not further trimmable without shrinking that generic allowance.
    The real copper/hole clearance (not just the keepout zone) was
    resolved separately via custom-notched pads on J2 and R3.
  - SW1 pth-inside-courtyard / silk-over-copper against J2 (5 entries):
    this edge of J2's courtyard carries the Arduino Nano module's real,
    measured ~6.6mm USB-connector overhang -- not an arbitrary margin, so
    it wasn't trimmed. Confirmed physically clear: SW1 is mounted on its
    own raised daughter PCB, and the switch pins coming through the
    mounting holes are shorter than that PCB is thick, so the USB
    connector body does not actually reach the switch.
  - Remaining silk_overlap/silk_over_copper (J1-vs-J2, J2-vs-H2, SW1-vs-J2):
    cosmetic silkscreen-outline interactions between the same
    fixed-position, real-geometry features above -- not fixable without
    either moving a locked part or misrepresenting a real dimension.
  - LED-array (R6-R11) and mounting-hole (H1/H2) reference designators,
    plus R1/C3's, are hidden on silkscreen (not deleted -- still in the
    BOM/schematic): at this pitch/footprint density there was no position
    that didn't overlap a neighboring part's own outline.

TBD component values (fab-irrelevant for bare-board gerbers, but matters
for an assembly quote): R1 (2k, sets ~500mA LiPo charge current) and R3/R4
(MT3608 feedback divider, 10k/1.3k) are both marked TBD/unverified in the
schematic -- not yet measured against real hardware.

Files:
  rc_car-F_Cu.gtl / B_Cu.gbl           copper layers
  rc_car-F_Mask.gts / B_Mask.gbs       soldermask
  rc_car-F_Silkscreen.gto / B_Silkscreen.gbo
  rc_car-Edge_Cuts.gm1                 board outline
  rc_car-PTH.drl / NPTH.drl            plated / non-plated drill
  rc_car-drill-report.txt              drill hit report
  rc_car-job.gbrjob                    Gerber job file (layer stackup info)
  rc_car_fab.zip                       all of the above, zipped for upload
  rc_car_BOM.csv                       bill of materials (grouped by Value+Footprint)
  rc_car_centroid.csv                  pick-and-place (both sides, mm, KiCad origin)
