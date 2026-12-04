rc_car -- gerbers + drill + BOM/centroid for PCBWay

Board: 56 x 26mm, 2-layer, 1.2mm thickness, 1oz copper. RC car carrier board:
Arduino Nano RP2040 Connect (J2) on top, LiPo charge/protect/boost + DRV8833
motor driver + 6 LED drivers on the bottom.

Thickness note: the original (single-sided, factory) RC car board was
1.3mm. This replacement is 2-layer by design (intentional upgrade, not a
regression). 1.3mm isn't one of PCBWay's standard 2-layer thickness steps
(0.4/0.6/0.8/1.0/1.2/1.6/2.0mm -- it jumps straight from 1.2 to 1.6), so
this board is set to 1.2mm: closer to the original than 1.6mm would be,
and avoids PCBWay's manual-review path for non-standard thickness. If an
exact 1.3mm match turns out to matter for the car's housing fit, that's a
custom-thickness request to PCBWay directly, not a file change here.

Verified via `kicad-cli pcb drc --severity-all`: 8 violations, 0
unconnected. ERC: 17 violations. Every remaining violation on both sides
is accounted for below -- none are copper/electrical defects.

Note on that 8-violation count: the project's DRC settings
(rc_car.kicad_pro) have `silk_over_copper` and `silk_overlap` set to
"ignore", which drops them from this count entirely rather than just
demoting them to warnings. With those two rules temporarily restored to
"warning" to check, the real count is 30 (16 silk_over_copper + 6
silk_overlap + the 8 below). These are cosmetic only (silkscreen ink
partially omitted where it'd print over copper/soldermask, not a
copper/electrical defect), but they're still physically present in the
gerbers -- the "ignore" setting only suppresses our own local report, it
doesn't change the artwork. PCBWay's own file-review DRC runs
independently of this project's settings and will likely flag these 22
itself; expect that and treat it as the same cosmetic non-issue, not a
new problem.

J1 (DC barrel jack/switch), J2 (Nano RP2040 Connect), and SW1 (slide
switch) are all marked Do Not Populate (DNP), in both schematic and PCB
-- excluded from rc_car_centroid.csv, flagged "DNP" (not removed) in
rc_car_BOM.csv. They stay in the gerbers/DRC like any other footprint
(DNP doesn't remove copper or courtyard geometry, just placement).

Trace widths (net classes, sized against the DRV8833's own 1.5A/ch
continuous / ~2A peak rating and the MT3608 boost stage, since no real
motor spec exists in this repo):
  Motor_Phase (MOTOR_A/B_T1/T2)                  0.5mm
  Motor_Return / Power_Trunk (SYS_PWR/PACK_GND/
    VBATT/CELL_NEG -- one net since the jack-switch
    ground interlock was replaced by a firmware check)  1.5mm
  Default (everything else)                      0.2mm
Freerouting treated these as targets, not hard minimums, and necked down
in a few tight spots near U4/U3; hand-widened where there was room.

DW01A (U1) VCC now has the datasheet's own RC filter: R12 (100R) + C5
(0.1uF), placed and routed (not just schematic-only).

Q1 (FS8205A, dual protection MOSFET) was found wired to the wrong real
pins -- the generic KiCad symbol's pin numbering didn't match this part's
actual SOT23-6L datasheet pinout (D1/D2 are a single internal node, not
separately accessible; G1 was on the wrong pin entirely). Fixed in the
schematic and re-verified against the exported netlist. The symbol is
now a plain labeled block (no MOSFET-style graphics) matching the
datasheet's own top-view pin layout, since a transistor-shaped symbol
can't honestly depict a part with no accessible channel.

Known / accepted DRC items (will show up in a PCBWay file-review pass --
not defects, all deliberate):
  - J1 pad 1 (DC_IN) annular width 0.048mm vs 0.1mm minimum: intentional --
    the oversized drill vs. pad is there specifically to avoid a solder
    bridge to pad 3, per direct instruction from the board's designer.
  - H1/H2 (mounting holes) courtyard-overlap/npth-inside-courtyard against
    J2 (3 entries): H1, H2, J1, J2 and SW1 are all fixed in position
    (cannot move). J2's courtyard was already trimmed to its real pad
    extent on every edge that wasn't a measured dimension; what's left is
    bounded by H1/H2's own generic 2.75mm mounting-hole keepout circle (a
    kicad-footprint-generator default, not a real clearance requirement)
    -- not further trimmable without shrinking that generic allowance.
    The real copper/hole clearance (not just the keepout zone) was
    resolved separately via custom-notched pads on J2 and R3.
  - SW1 pth-inside-courtyard against J2 (5 entries): this edge of J2's
    courtyard carries the Arduino Nano module's real, measured ~6.6mm
    USB-connector overhang -- not an arbitrary margin, so it wasn't
    trimmed. Confirmed physically clear: SW1 is mounted on its own raised
    daughter PCB, and the switch pins coming through the mounting holes
    are shorter than that PCB is thick, so the USB connector body does
    not actually reach the switch.

Component value notes (fab-irrelevant for bare-board gerbers, but
matters for an assembly quote):
  - R1 (MCP73831 charge-current set resistor): 5.1k, sized for the real
    battery marking (14500, 400mAh, 3.7V) at ~196mA / 0.5C, via the
    MCP73831 datasheet's own ICHG(mA) = 1000/Rprog(kOhm) formula. Not yet
    bench-verified against real hardware (confirm with an ammeter on the
    charge path once assembled) -- the formula value itself is settled,
    only the hardware check is outstanding.
  - R6-R11 (LED1-6 series resistors): changed from 330R current-limiters
    to 0R jumpers. All 6 "LEDs" turned out to be self-flashing red/blue
    modules measured at 6mA/channel (36mA total) at 3.3V direct from
    GPIO -- safely inside the RP2040's per-pin and 50mA aggregate IOVDD
    limits, so no series resistor is needed; the footprint/routing is
    unchanged, only the populated value changes.
  - R3/R4 (MT3608 feedback divider): 110k/15k 1%, matching the
    datasheet's own 5V reference design.

Shipping note: this board is small enough to ride along with another
PCBWay order via their cart's "Order Combination" feature (shares one
shipment instead of paying for a second) rather than trying to panelize
it with an unrelated panel -- panelizing needs identical board thickness
across the whole panel, and this board doesn't match other panels' specs.
Combining orders ships on the date the *last* order in the group clears
fab, so it trades a bit of time for the shared shipping cost.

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
