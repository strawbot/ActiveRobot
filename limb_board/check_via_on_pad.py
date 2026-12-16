#!/usr/bin/env python3
"""Flag any via whose DRILLED HOLE falls inside a pad's SOLDER PASTE opening
-- not a pad's bare copper. Confirmed against this project's own fab
ground truth (limb_board/panel/fab_output/README.txt, "Via-in-pad note"):
PCBWay's real via-in-pad warning on this exact panel covered exactly two
spots -- Q4 pad 2 (a real catch, since fixed by moving the via) and
Body-A2 pad 4, which PCBWay itself waved off as N/A because that pad is on
a DNP, hand-mounted part they never stencil paste or reflow. A first,
cruder version of this script tested hole-vs-copper and found 30 "hits"
across the two boards actually sent -- including Body-A2 (right call,
geometrically, but the wrong criterion: PCBWay never objected to it,
because copper overlap alone isn't what they check). The fix: test the
hole against the pad's actual paste-stencil opening (F.Paste/B.Paste), and
skip pads with no paste layer at all (through-hole pads, hand-soldered
pads like A2) and footprints marked DNP -- paste is never printed there,
so a hole underneath it is not a manufacturing risk regardless of what the
bare copper shape says. Two via copper rings or a via ring and a pad
copper edge touching, with no hole anywhere near the pad's paste opening,
is normal tight routing and not this check's concern.

Why this exists: KiCad's DRC clearance check treats touching copper on the
same net as "connected", not as a violation -- so a via hole dropped inside
a pad of its own net (classic via-in-pad) is invisible to DRC, with or
without a custom .kicad_dru rule (confirmed empirically: a custom rule using
`A.Type == 'Via' && B.Type == 'Pad'` with a clearance constraint produced
zero hits against a synthetic same-net via-on-pad case). A via on a pad of a
genuinely different net already trips the plain default clearance check, so
that case isn't this script's job -- this one is specifically for the gap.

This uses KiCad's own pad/via shapes (PAD.GetEffectiveShape, which already
accounts for roundrect/oval/custom pad geometry and footprint rotation/
flip), not a hand-rolled geometry re-implementation, so there's no separate
rotation/mirror math to get wrong here.

Must run with KiCad's own bundled Python (it ships the `pcbnew` module),
not the system python3:

    /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3 \\
        check_via_on_pad.py <board.kicad_pcb> [<board2.kicad_pcb> ...]

Exit code is the total number of findings across all boards (0 = clean).
"""
import re
import sys

try:
    import pcbnew
except ImportError:
    sys.exit(
        "error: no 'pcbnew' module in this interpreter. Run this script "
        "with KiCad's own bundled Python instead of the system python3, e.g.\n"
        "  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/"
        "Versions/3.9/bin/python3 " + " ".join(sys.argv)
    )


def _matching_paren(text, open_idx):
    """Index of the ')' that closes the '(' at open_idx, respecting quoted
    strings (net/reference names in this project routinely contain literal
    parens, e.g. "Net-(Q1-D)", which would otherwise miscount)."""
    depth = 0
    i = open_idx
    in_str = False
    while i < len(text):
        c = text[i]
        if in_str:
            if c == "\\":
                i += 1  # skip escaped char
            elif c == '"':
                in_str = False
        elif c == '"':
            in_str = True
        elif c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    raise ValueError(f"unbalanced parens from index {open_idx}")


def _declared_nets_by_uuid(path):
    """Map uuid -> net name exactly as written on disk, for every pad and
    via. Needed because pcbnew's own connectivity build silently reassigns
    an item's in-memory net to whatever it's physically touching (confirmed
    empirically: a synthetic via declared on net 'GND', dropped onto a pad
    of a different net, loads with GetNetCode()/GetNetname() both reporting
    the PAD's net, not 'GND') -- which would make same-net-vs-different-net
    classification silently wrong for exactly the shorted-pad case this
    script cares about most. Reading the net straight from the file sidesteps
    that merge entirely for the purpose of this one classification; the
    actual overlap detection still uses pcbnew's own (trustworthy) geometry."""
    text = open(path, encoding="utf-8").read()
    declared = {}
    for kw in ("(pad ", "(via"):
        start = 0
        while True:
            idx = text.find(kw, start)
            if idx == -1:
                break
            end = _matching_paren(text, idx)
            block = text[idx:end]
            start = end
            uuid_m = re.search(r'\(uuid "([0-9a-fA-F-]+)"\)', block)
            if not uuid_m:
                continue
            net_m = re.search(r'\(net "([^"]*)"\)', block)
            declared[uuid_m.group(1)] = net_m.group(1) if net_m else ""
    return declared


# a via has no paste layer of its own (paste is a stencil-opening concept
# that only applies to a footprint's pads) -- what matters is whether the
# via's *hole* actually reaches the board surface a given paste layer sits
# on, so pair each paste layer with the copper layer on that same surface.
PASTE_TO_SURFACE_CU = {pcbnew.F_Paste: pcbnew.F_Cu, pcbnew.B_Paste: pcbnew.B_Cu}


def check_board(path):
    board = pcbnew.LoadBoard(path)
    declared_net = _declared_nets_by_uuid(path)

    vias = [t for t in board.GetTracks() if t.Type() == pcbnew.PCB_VIA_T]
    # only pads that actually get solder paste: skip DNP footprints (never
    # stenciled/reflowed regardless of footprint geometry) and skip pads
    # with no paste layer at all (through-hole, hand-soldered/castellated).
    pads = [
        pad
        for fp in board.GetFootprints() if not fp.IsDNP()
        for pad in fp.Pads()
        if any(pad.IsOnLayer(layer) for layer in PASTE_TO_SURFACE_CU)
    ]

    findings = []
    for via in vias:
        via_pos = via.GetPosition()
        hole_radius = via.GetDrill() // 2  # the hole itself, not the via's copper ring
        via_net = declared_net.get(via.m_Uuid.AsString(), via.GetNetname())
        circle = pcbnew.SHAPE_CIRCLE(via_pos, hole_radius)

        for pad in pads:
            # cheap reject first -- avoids an expensive exact-shape Collide()
            # call for the overwhelming majority of pads that aren't anywhere
            # near this via.
            if not pad.GetBoundingBox().GetInflated(hole_radius).Contains(via_pos):
                continue

            for layer, surface_cu in PASTE_TO_SURFACE_CU.items():
                if not (via.IsOnLayer(surface_cu) and pad.IsOnLayer(layer)):
                    continue
                if not pad.GetEffectiveShape(layer).Collide(circle, 0):
                    continue

                fp = pad.GetParentFootprint()
                pad_pos = pad.GetPosition()
                dist_mm = (via_pos - pad_pos).EuclideanNorm() / 1e6
                pad_net = declared_net.get(pad.m_Uuid.AsString(), pad.GetNetname())
                findings.append({
                    "board": path,
                    "layer": board.GetLayerName(layer),
                    "via_pos_mm": (via_pos.x / 1e6, via_pos.y / 1e6),
                    "via_net": via_net or "(no net)",
                    "pad_ref": fp.GetReference(),
                    "pad_name": pad.GetPadName(),
                    "pad_net": pad_net or "(no net)",
                    "center_dist_mm": round(dist_mm, 3),
                    "same_net": via_net == pad_net,
                })
                break  # one hit per via/pad pair; don't double-count shared layers

    return findings


def main(argv):
    if not argv:
        sys.exit("usage: check_via_on_pad.py <board.kicad_pcb> [<board2.kicad_pcb> ...]")

    total = 0
    for path in argv:
        findings = check_board(path)
        total += len(findings)
        print(f"\n== {path} ==")
        if not findings:
            print("  clean: no via overlaps any pad")
            continue
        for f in findings:
            kind = "SAME NET (likely intentional via-in-pad)" if f["same_net"] else "DIFFERENT NET (likely a real short)"
            print(
                f"  [{kind}] via hole on {f['layer']} at ({f['via_pos_mm'][0]:.3f}, "
                f"{f['via_pos_mm'][1]:.3f})mm, net '{f['via_net']}' falls inside "
                f"{f['pad_ref']} pad '{f['pad_name']}' (net '{f['pad_net']}'), "
                f"centers {f['center_dist_mm']}mm apart"
            )

    print(f"\ntotal findings: {total}")
    return total


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
